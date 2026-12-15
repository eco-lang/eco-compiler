package eco.runtime;

/** The benchmark haystacks and needles (examples/benchmarks/src/StringSearch.elm), built directly. */
public final class R1Data {
    private R1Data() {}

    public static final int N = 4096, COUNT = 256;

    public static String text() {
        StringBuilder filler = new StringBuilder();
        for (int i = 0; i < 512; i++) filler.append("abcdefgh");
        StringBuilder sb = new StringBuilder(N * COUNT);
        for (int i = 0; i < COUNT; i++) {
            sb.append(filler, 0, N - 16);
            sb.append('|').append(String.format("%06d", i)).append('|');
            sb.append(i % 7 == 3 ? "<b>x</b>" : "ooooooo.");
        }
        return sb.toString();
    }

    /** byte form, as decodeAscii / a flattened all-ASCII rope. */
    public static EStr utf8() {
        String t = text();
        byte[] b = new byte[t.length()];
        for (int i = 0; i < b.length; i++) b[i] = (byte) t.charAt(i);
        return new EStr(b, 0, b.length);
    }

    /** char form ending in é, as forceUtf16. */
    public static EStr flat() {
        String t = text() + "é";
        return new EStr(t.toCharArray(), 0, t.length());
    }

    /** a rope built as `text` builds it, by EStrs.append, one chunk at a time. */
    public static Object rope() {
        StringBuilder filler = new StringBuilder();
        for (int i = 0; i < 512; i++) filler.append("abcdefgh");
        Object fb = EStrs.fromJava(filler.toString());
        Object acc = Empty.INSTANCE;
        for (int i = 0; i < COUNT; i++) {
            Object left = EStrs.sub(fb, 0, N - 16);
            Object tail = EStrs.fromJava("|" + String.format("%06d", i) + "|" + (i % 7 == 3 ? "<b>x</b>" : "ooooooo."));
            acc = EStrs.append(acc, EStrs.append(left, tail));
        }
        return acc;
    }

    public static final String[] CONTAINS = {"|000001|", "|000255|", "|999999|", "abcdefghabcdefghZ"};
    public static final String[] INDEXES = {"|", "<b>", "o.", "</b>abcd"};

    public static Object lit(String s) { return EStrs.fromJava(s); }
}
