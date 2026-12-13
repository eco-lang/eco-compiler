/** Literal factory for the startup test: a flat byte[] string from the ldc'd java.lang.String. */
final class Lit {
    private Lit() {}

    static Object of(String s) {
        int n = s.length();
        for (int i = 0; i < n; i++) {
            if (s.charAt(i) >= 0x80) {
                return new SA(s.getBytes(java.nio.charset.StandardCharsets.UTF_16LE), 0, n, (byte) 1);
            }
        }
        return new SA(s.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1), 0, n, (byte) 0);
    }

    /** Baseline: today's literal (the java.lang.String itself, stored in a field). */
    static Object java(String s) {
        return s;
    }
}
