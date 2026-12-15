package eco.runtime;

import java.nio.charset.StandardCharsets;

/** The JDK's String.indexOf intrinsics on a Latin-1 copy of the 1 MiB haystack, per call. */
public final class R1Jdk {
    private R1Jdk() {}

    public static void main(String[] args) {
        byte[] b = R1Data.utf8().a;
        String hs = new String(b, StandardCharsets.ISO_8859_1);
        String hu = R1Data.text() + "ā"; // UTF-16 coder
        long w = 800_000_000L;
        System.out.printf("latin1 indexOf('Z')        %8.0f ns%n", R1Bench.time(() -> hs.indexOf('Z'), w));
        System.out.printf("latin1 indexOf(\"Z\")        %8.0f ns%n", R1Bench.time(() -> hs.indexOf("Z"), w));
        System.out.printf("latin1 indexOf(\"|999999|\") %8.0f ns%n", R1Bench.time(() -> hs.indexOf("|999999|"), w));
        System.out.printf("latin1 indexOf(\"abcdefghabcdefghZ\") %8.0f ns%n", R1Bench.time(() -> hs.indexOf("abcdefghabcdefghZ"), w));
        System.out.printf("utf16 indexOf('Z')         %8.0f ns%n", R1Bench.time(() -> hu.indexOf('Z'), w));
        System.out.printf("utf16 indexOf(\"|999999|\")  %8.0f ns%n", R1Bench.time(() -> hu.indexOf("|999999|"), w));
        System.out.printf("latin1 copy new String(b)  %8.0f ns%n", R1Bench.time(() -> new String(b, StandardCharsets.ISO_8859_1).length(), w));
    }
}
