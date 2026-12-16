package kernel;

import eco.kernel.elm.Char;
import kernel.support.CharTables;
import kernel.support.StrCheck;

/**
 * Self-test of the Char kernel (eco.kernel.elm.Char): fromCode clamping and toCode (KERN_008,
 * CharExports.cpp), and the simple case mapping against the expected values of
 * test/eco-divergence/src/CharSimpleCaseTest.elm and, in full, against the native tables
 * runtime/src/allocator/CaseMapTables.hpp read independently of the generated Java class.
 */
public final class CharTest {
    private CharTest() {}

    public static void main(String[] args) {
        StrCheck t = StrCheck.start("CharTest");

        // fromCode / toCode (CharExports.cpp:12-25, KERN_008).
        t.eq("fromCode A", 0x41, Char.fromCode(65));
        t.eq("fromCode max", 0x10FFFF, Char.fromCode(0x10FFFF));
        t.eq("fromCode above max", 0xFFFD, Char.fromCode(0x110000));
        t.eq("fromCode -1", 0xFFFD, Char.fromCode(-1));
        t.eq("fromCode 2^32 + 65 not truncated", 0xFFFD, Char.fromCode((1L << 32) + 65));
        t.eq("fromCode min", 0xFFFD, Char.fromCode(Long.MIN_VALUE));
        t.eq("fromCode surrogate passes", 0xD800, Char.fromCode(0xD800));
        t.eq("fromCode 0", 0, Char.fromCode(0));
        t.eq("toCode", 0x1F600L, Char.toCode(0x1F600));
        t.eq("toCode surrogate", 0xDC00L, Char.toCode(0xDC00));
        t.eq("toCode unsigned", 0xFFFFFFFFL, Char.toCode(-1));

        // CharSimpleCaseTest (test/eco-divergence/src).
        t.eq("up DF", 0xDF, Char.toUpper(0xDF));
        t.eq("up FB01", 0xFB01, Char.toUpper(0xFB01));
        t.eq("up 1F80", 0x1F88, Char.toUpper(0x1F80));
        t.eq("up 1FB3", 0x1FBC, Char.toUpper(0x1FB3));
        t.eq("up 1FBC", 0x1FBC, Char.toUpper(0x1FBC));
        t.eq("lo 130", 0x69, Char.toLower(0x130));
        t.eq("up 130", 0x130, Char.toUpper(0x130));
        t.eq("up E9", 0xC9, Char.toUpper(0xE9));
        t.eq("lo 416", 0x436, Char.toLower(0x416));
        t.eq("up 10428", 0x10400, Char.toUpper(0x10428));
        t.eq("lo 3A3", 0x3C3, Char.toLower(0x3A3));
        t.eq("up 17F", 0x53, Char.toUpper(0x17F));
        t.eq("lo 212A", 0x6B, Char.toLower(0x212A));
        t.eq("uplo 1E9E", 0xDF, Char.toUpper(Char.toLower(0x1E9E)));
        // loc: "DF 49 130 DF 69 69"
        t.eq("loc up DF", 0xDF, Char.toLocaleUpper(0xDF));
        t.eq("loc up 69", 0x49, Char.toLocaleUpper(0x69));
        t.eq("loc up 130", 0x130, Char.toLocaleUpper(0x130));
        t.eq("loc lo DF", 0xDF, Char.toLocaleLower(0xDF));
        t.eq("loc lo 69", 0x69, Char.toLocaleLower(0x69));
        t.eq("loc lo 130", 0x69, Char.toLocaleLower(0x130));

        // ASCII and the edges.
        for (int c = 0; c < 0x80; c++) {
            int wantUp = (c >= 'a' && c <= 'z') ? c - 32 : c;
            int wantLo = (c >= 'A' && c <= 'Z') ? c + 32 : c;
            t.ok("ascii up " + c, Char.toUpper(c) == wantUp);
            t.ok("ascii lo " + c, Char.toLower(c) == wantLo);
        }
        t.eq("up surrogate", 0xD800, Char.toUpper(0xD800));
        t.eq("up max", 0x10FFFF, Char.toUpper(0x10FFFF));
        t.eq("up negative", -1, Char.toUpper(-1));
        t.eq("up last table entry", 0x1E921, Char.toUpper(0x1E943));
        t.eq("lo last table entry", 0x1E943, Char.toLower(0x1E921));

        // Every code point against the native tables, read here from CaseMapTables.hpp itself.
        CharTables tables = CharTables.load();
        if (tables == null) {
            System.out.println("CharTest: CaseMapTables.hpp not found; full-table check skipped");
        } else {
            t.eq("upper pairs", 1505, tables.upper().size());
            t.eq("lower pairs", 1488, tables.lower().size());
            int badUp = 0;
            int badLo = 0;
            for (int cp = 0; cp <= 0x10FFFF; cp++) {
                if (Char.toUpper(cp) != tables.upper().getOrDefault(cp, cp)) {
                    if (badUp++ < 5) {
                        System.out.println("  toUpper mismatch at U+" + Integer.toHexString(cp));
                    }
                }
                if (Char.toLower(cp) != tables.lower().getOrDefault(cp, cp)) {
                    if (badLo++ < 5) {
                        System.out.println("  toLower mismatch at U+" + Integer.toHexString(cp));
                    }
                }
            }
            t.eq("toUpper matches native table at every code point", 0, badUp);
            t.eq("toLower matches native table at every code point", 0, badLo);
        }

        t.done();
    }
}
