package eco.runtime;

/**
 * A boxed Char (D4): one Unicode code point, 0..0x10FFFF, a lone surrogate included (KERN_008). It is
 * the heap form of a Char; in a method and at calls a Char is an {@code int}.
 */
public final class ElmChar {
    /** The code point. */
    public final int code;

    private static final ElmChar[] ASCII = new ElmChar[256];

    static {
        for (int i = 0; i < ASCII.length; i++) {
            ASCII[i] = new ElmChar(i);
        }
    }

    private ElmChar(int code) {
        this.code = code;
    }

    /** Returns the box for {@code code} (shared for code points below 256). */
    public static ElmChar of(int code) {
        if (code >= 0 && code < ASCII.length) {
            return ASCII[code];
        }
        return new ElmChar(code);
    }

    @Override
    public String toString() {
        return Character.isValidCodePoint(code) ? new String(Character.toChars(code)) : "\uFFFD";
    }
}
