package eco.kernel.elm.html;

/**
 * elm/virtual-dom 1.0.5's XSS checks, a port of elm-kernel-cpp/src/virtual-dom/XssFilters.cpp (VDOM_003):
 * pure predicates on UTF-16 text that return what that runtime's regexes return.
 *
 * <pre>
 *   _VirtualDom_RE_script        /^script$/i
 *   _VirtualDom_RE_on_formAction /^(on|formAction$)/i
 *   _VirtualDom_RE_js            /^\s*j\s*a\s*v\s*a\s*s\s*c\s*r\s*i\s*p\s*t\s*:/i
 *   _VirtualDom_RE_js_html       /^\s*(j\s*a…t\s*:|d\s*a\s*t\s*a\s*:\s*t\s*e\s*x\s*t\s*\/\s*h\s*t\s*m\s*l\s*(,|;))/i
 * </pre>
 *
 * <p>{@code \s} is ECMAScript WhiteSpace and LineTerminator ({@link #isJsSpace}), and {@code /i} without the
 * {@code u} flag folds only ASCII letters here. {@link #isInnerHtmlOrFormAction} is an exact, case-sensitive
 * comparison.
 */
public final class Xss {
    private Xss() {}

    /** Returns the index past no match ({@code std::u16string::npos}). */
    private static final int NO_MATCH = -1;

    /** XssFilters.cpp:9-11. */
    private static char asciiLower(char c) {
        return (c >= 'A' && c <= 'Z') ? (char) (c + 32) : c;
    }

    /** XssFilters.cpp:13-15. */
    private static boolean isAsciiLetter(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }

    /** Whether {@code s} equals the ASCII {@code word}, ASCII-case-insensitively (XssFilters.cpp:18-26). */
    private static boolean equalsIgnoreCase(CharSequence s, String word) {
        if (s.length() != word.length()) {
            return false;
        }
        for (int i = 0; i < word.length(); i++) {
            if (asciiLower(s.charAt(i)) != asciiLower(word.charAt(i))) {
                return false;
            }
        }
        return true;
    }

    /**
     * Whether {@code c} is a JavaScript {@code \s} character: U+0009 to U+000D, U+0020, U+00A0, U+1680,
     * U+2000 to U+200A, U+2028, U+2029, U+202F, U+205F, U+3000 or U+FEFF (XssFilters.cpp:30-34).
     */
    public static boolean isJsSpace(char c) {
        return (c >= 0x0009 && c <= 0x000D) || c == 0x0020 || c == 0x00A0 || c == 0x1680
                || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F
                || c == 0x205F || c == 0x3000 || c == 0xFEFF;
    }

    /**
     * The index just past a loose match of the ASCII {@code pattern} at {@code s[i]}, or -1 (XssFilters.cpp:36-51):
     * JavaScript spaces are skipped before each pattern character, letters match ASCII-case-insensitively, any
     * other character must be equal, and spaces after the last pattern character are not consumed.
     */
    static int looseMatch(CharSequence s, int i, String pattern) {
        for (int p = 0; p < pattern.length(); p++) {
            while (i < s.length() && isJsSpace(s.charAt(i))) {
                i++;
            }
            if (i >= s.length()) {
                return NO_MATCH;
            }
            char want = pattern.charAt(p);
            char got = s.charAt(i);
            if (isAsciiLetter(want)) {
                if (asciiLower(got) != asciiLower(want)) {
                    return NO_MATCH;
                }
            } else if (got != want) {
                return NO_MATCH;
            }
            i++;
        }
        return i;
    }

    /** {@code /^script$/i} (XssFilters.cpp:53-55). */
    public static boolean isScriptTag(CharSequence s) {
        return equalsIgnoreCase(s, "script");
    }

    /** {@code /^(on|formAction$)/i} (XssFilters.cpp:57-60). */
    public static boolean isOnOrFormAction(CharSequence s) {
        if (s.length() >= 2 && asciiLower(s.charAt(0)) == 'o' && asciiLower(s.charAt(1)) == 'n') {
            return true;
        }
        return equalsIgnoreCase(s, "formaction");
    }

    /** Exactly {@code innerHTML}, {@code outerHTML} or {@code formAction}; case matters (XssFilters.cpp:62-64). */
    public static boolean isInnerHtmlOrFormAction(CharSequence s) {
        return "innerHTML".contentEquals(s) || "outerHTML".contentEquals(s) || "formAction".contentEquals(s);
    }

    /** {@code _VirtualDom_RE_js} (XssFilters.cpp:66-68). */
    public static boolean isJavaScriptUri(CharSequence s) {
        return looseMatch(s, 0, "javascript:") != NO_MATCH;
    }

    /** {@code _VirtualDom_RE_js_html} (XssFilters.cpp:70-76). */
    public static boolean isJavaScriptOrHtmlUri(CharSequence s) {
        if (isJavaScriptUri(s)) {
            return true;
        }
        int e = looseMatch(s, 0, "data:text/html");
        if (e == NO_MATCH) {
            return false;
        }
        while (e < s.length() && isJsSpace(s.charAt(e))) {
            e++;
        }
        return e < s.length() && (s.charAt(e) == ',' || s.charAt(e) == ';');
    }
}
