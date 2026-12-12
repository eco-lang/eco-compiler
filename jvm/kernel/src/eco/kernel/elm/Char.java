package eco.kernel.elm;

import eco.runtime.Rt;

/**
 * The elm/core Char kernel ({@code Elm_Kernel_Char_*}; elm-kernel-cpp/src/core/CharExports.cpp). A
 * Char is an {@code int} code point at calls (D4), 0..0x10FFFF, a lone surrogate being its own value
 * (KERN_008). Case mapping is the Unicode simple case mapping from eco's tables ({@link CaseTables}),
 * never {@link Character#toUpperCase(int)}, whose Unicode version differs.
 */
public final class Char {
    private Char() {}

    /**
     * {@code Char.fromCode} (CharExports.cpp:12): {@code code} when in 0..0x10FFFF (surrogates
     * included), U+FFFD otherwise, checked on the full 64-bit Int; the same as {@code eco.char.fromInt}.
     */
    public static int fromCode(long code) {
        return Rt.charFromInt(code);
    }

    /** {@code Char.toCode} (CharExports.cpp:23): the code point, read unsigned. */
    public static long toCode(int c) {
        return c & 0xFFFFFFFFL;
    }

    /** {@code Char.toUpper} (CharExports.cpp:32): the simple uppercase mapping. */
    public static int toUpper(int c) {
        return Str.upper(c);
    }

    /** {@code Char.toLower} (CharExports.cpp:27): the simple lowercase mapping. */
    public static int toLower(int c) {
        return Str.lower(c);
    }

    /** {@code Char.toLocaleUpper} (CharExports.cpp:42): {@link #toUpper}, there being no locale. */
    public static int toLocaleUpper(int c) {
        return Str.upper(c);
    }

    /** {@code Char.toLocaleLower} (CharExports.cpp:37): {@link #toLower}, there being no locale. */
    public static int toLocaleLower(int c) {
        return Str.lower(c);
    }
}
