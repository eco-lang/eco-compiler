import java.nio.charset.StandardCharsets;

/** B4: conversion between a byte[] ASCII/UTF-16 string and java.lang.String at kernel edges. */
final class Conv {
    private Conv() {}

    /** ours -> java: ASCII bytes. */
    static String toJavaAscii(byte[] v, int off, int len) {
        return new String(v, off, len, StandardCharsets.ISO_8859_1);
    }

    /** ours -> java: UTF-16LE bytes. */
    static String toJavaWide(byte[] v, int off, int len) {
        return new String(v, off << 1, len << 1, StandardCharsets.UTF_16LE);
    }

    /** ours -> java: UTF-16LE bytes through a char[] (manual). */
    static String toJavaWideManual(byte[] v, int off, int len) {
        char[] c = new char[len];
        for (int i = 0; i < len; i++) {
            int j = (off + i) << 1;
            c[i] = (char) ((v[j] & 0xff) | ((v[j + 1] & 0xff) << 8));
        }
        return new String(c);
    }

    /** java -> ours, variant 1: charAt scan for ASCII, then getBytes(ISO_8859_1) or UTF_16LE. */
    static byte[] fromJavaScan(String s) {
        for (int i = 0, n = s.length(); i < n; i++) {
            if (s.charAt(i) >= 0x80) {
                return s.getBytes(StandardCharsets.UTF_16LE);
            }
        }
        return s.getBytes(StandardCharsets.ISO_8859_1);
    }

    /**
     * java -> ours, variant 2: getBytes(US_ASCII) replaces every non-ASCII unit by '?'; only when a '?'
     * appears is the text checked unit by unit.
     */
    static byte[] fromJavaAsciiFirst(String s) {
        byte[] b = s.getBytes(StandardCharsets.US_ASCII);
        for (byte x : b) {
            if (x == '?') {
                return fromJavaScan(s);
            }
        }
        return b;
    }

    /** java -> ours, variant 3: the deprecated String.getBytes(int,int,byte[],int) (low bytes), after a scan. */
    @SuppressWarnings("deprecation")
    static byte[] fromJavaLowBytes(String s) {
        int n = s.length();
        for (int i = 0; i < n; i++) {
            if (s.charAt(i) >= 0x80) {
                return s.getBytes(StandardCharsets.UTF_16LE);
            }
        }
        byte[] b = new byte[n];
        s.getBytes(0, n, b, 0);
        return b;
    }

    public static void main(String[] args) {
        for (int n : new int[] {20, 1000, 200_000}) {
            byte[] v = H.text(n);
            String js = new String(v, StandardCharsets.ISO_8859_1);
            String jw = js.substring(0, n - 1) + "λ";
            byte[] w = jw.getBytes(StandardCharsets.UTF_16LE);
            int reps = Math.max(1, 2_000_000 / n);
            H.measure("B4\tours->java ascii new String(ISO_8859_1)\t" + n, reps, 10, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += toJavaAscii(v, 0, n).length();
                }
                return r;
            });
            H.measure("B4\tours->java wide new String(UTF_16LE)\t" + n, reps, 10, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += toJavaWide(w, 0, n).length();
                }
                return r;
            });
            H.measure("B4\tours->java wide via char[]\t" + n, reps, 10, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += toJavaWideManual(w, 0, n).length();
                }
                return r;
            });
            H.measure("B4\tjava->ours ascii scan+getBytes(ISO)\t" + n, reps, 10, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += fromJavaScan(js).length;
                }
                return r;
            });
            H.measure("B4\tjava->ours ascii getBytes(US_ASCII)+'?' scan\t" + n, reps, 10, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += fromJavaAsciiFirst(js).length;
                }
                return r;
            });
            H.measure("B4\tjava->ours ascii scan+getBytes(int,int,byte[],int)\t" + n, reps, 10, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += fromJavaLowBytes(js).length;
                }
                return r;
            });
            H.measure("B4\tjava->ours wide scan+getBytes(UTF_16LE)\t" + n, reps, 10, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += fromJavaScan(jw).length;
                }
                return r;
            });
            H.measure("B4\tbaseline java substring copy (today)\t" + n, reps, 10, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += js.substring(1).length();
                }
                return r;
            });
        }
    }
}
