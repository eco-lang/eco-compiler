package eco.kernel.eco;

import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.HashSlot;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.shape.CustomJO;
import eco.runtime.shape.CustomO2;
import java.util.Random;
import kernel.support.KT;

/**
 * The hash intrinsics' helpers against the walker (JVM phase 5 H10, CGEN_095): on generated values, a
 * typed {@link HashOps} chain (marker, int, float, char, bool, boolword, string, hashed steps, with
 * {@code walk} for the fields a chain does not unroll, under the walker's item rules), {@code walk} itself,
 * and the hash slot (top-level fill and read, {@code FNV.hashed}, {@code eco.hashed.view}) give exactly
 * {@link ValueHash#hash}. Includes -0.0, NaN, the empty String, negative and extreme Ints, long and
 * non-ASCII Strings, lists past the item bound (negative items after a walk), nested slotted objects whose
 * slot holds a wrong number (a nested slot is never read) and equality of slotted and plain objects.
 * Absolute numbers are native's (test/jvm/lowering/hash.mlir, ecoc -emit=jit).
 */
public final class HashOpsTest {
    private HashOpsTest() {}

    /** A hash-slotted constructor of layout C:OO, as the lowering's eco/program/shapes/CustomO2$H. */
    static final class SlottedO2 extends CustomO2 implements HashSlot {
        int slot;

        SlottedO2(int tag, Object a, Object b) {
            super(tag, a, b);
        }

        @Override
        public int getHashSlot() {
            return slot;
        }

        @Override
        public void setHashSlot(int h) {
            slot = h;
        }
    }

    /** A hash-slotted constructor of layout C:JO. */
    static final class SlottedJO extends CustomJO implements HashSlot {
        int slot;

        SlottedJO(int tag, long a, Object b) {
            super(tag, a, b);
        }

        @Override
        public int getHashSlot() {
            return slot;
        }

        @Override
        public void setHashSlot(int h) {
            slot = h;
        }
    }

    static final long OFFSET = 2166136261L;
    static final Random R = new Random(20261213);

    public static void main(String[] args) {
        KT t = KT.start("HashOpsTest");
        nativeNumbers(t);
        strings(t);
        int mismatches = 0;
        for (int round = 0; round < 4000; round++) {
            mismatches += chains(t, round);
        }
        t.eq("chain mismatches over 4000 random records/tuples", 0, mismatches);
        walkItems(t);
        slots(t);
        t.done();
    }

    // ---- values ----------------------------------------------------------------------------------

    static long anInt() {
        return switch (R.nextInt(6)) {
            case 0 -> Long.MIN_VALUE;
            case 1 -> Long.MAX_VALUE;
            case 2 -> -R.nextInt(1000);
            case 3 -> R.nextLong();
            case 4 -> 0;
            default -> R.nextInt(100);
        };
    }

    static double aFloat() {
        return switch (R.nextInt(7)) {
            case 0 -> -0.0;
            case 1 -> 0.0;
            case 2 -> Double.NaN;
            case 3 -> Double.NEGATIVE_INFINITY;
            case 4 -> -R.nextDouble() * 1e9;
            default -> R.nextGaussian();
        };
    }

    static int aChar() {
        return switch (R.nextInt(4)) {
            case 0 -> 'a' + R.nextInt(26);
            case 1 -> 0x1F600 + R.nextInt(50); // astral
            case 2 -> 0xD800 + R.nextInt(0x800); // lone surrogate
            default -> R.nextInt(0x10000);
        };
    }

    /** A String Elm value: Empty for "", else through the test helper (the current String form). */
    static Object aString() {
        int n = switch (R.nextInt(5)) {
            case 0 -> 0;
            case 1 -> 1 + R.nextInt(10);
            case 2 -> 60 + R.nextInt(10); // around the table/intrinsic boundary
            case 3 -> 100 + R.nextInt(300);
            default -> 1 + R.nextInt(40);
        };
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < n; i++) {
            sb.append(R.nextInt(4) == 0 ? (char) R.nextInt(0x10000) : (char) ('a' + R.nextInt(26)));
        }
        return n == 0 ? Empty.INSTANCE : KT.s(sb.toString());
    }

    /** Any value, up to nesting `depth`. */
    static Object aValue(int depth) {
        int k = R.nextInt(depth <= 0 ? 7 : 12);
        return switch (k) {
            case 0 -> Long.valueOf(anInt());
            case 1 -> Double.valueOf(aFloat());
            case 2 -> ElmChar.of(aChar());
            case 3 -> R.nextBoolean() ? Boolean.TRUE : Boolean.FALSE;
            case 4 -> aString();
            case 5 -> Empty.INSTANCE;
            case 6 -> FNV.hashed(Long.valueOf(anInt()));
            case 7 -> Shapes.tuple2(aValue(depth - 1), aValue(depth - 1));
            case 8 -> Shapes.custom(R.nextInt(5), aValue(depth - 1), aValue(depth - 1));
            case 9 -> aList(depth - 1, R.nextInt(R.nextInt(8) == 0 ? 400 : 6));
            case 10 -> slotted(aValue(depth - 1), aValue(depth - 1), R.nextBoolean());
            default -> Shapes.record(aValue(depth - 1), aValue(depth - 1), aValue(depth - 1));
        };
    }

    static Object aList(int depth, int n) {
        Object l = Empty.INSTANCE;
        for (int i = 0; i < n; i++) {
            l = Shapes.cons(R.nextBoolean() ? Long.valueOf(anInt()) : aValue(depth), l);
        }
        return l;
    }

    /** A slotted C:OO; with `corrupt`, its slot holds a wrong number (a nested slot must not be read). */
    static Object slotted(Object a, Object b, boolean corrupt) {
        SlottedO2 s = new SlottedO2(3, a, b);
        if (corrupt) {
            s.slot = 0x5EED;
        }
        return s;
    }

    // ---- the chain a typed eco.hash of a tuple/record emits ------------------------------------------

    /** One field, at its kind's step; a generic field through walk (state and items updated). */
    static long[] field(long state, long items, Object v, int depth) {
        if (v instanceof Long l) {
            return new long[] {HashOps.mixInt(state, l), items};
        }
        if (v instanceof Double d) {
            return new long[] {HashOps.mixFloat(state, d), items};
        }
        if (v instanceof ElmChar c) {
            return new long[] {HashOps.mixChar(state, c.code), items};
        }
        if (v instanceof Boolean b) {
            return new long[] {R.nextBoolean() ? HashOps.mixBoolWord(state, b) : HashOps.mixBool(state, b ? 1 : 0), items};
        }
        if (v instanceof Hashed h) {
            return new long[] {HashOps.mixHashed(state, h), items};
        }
        if (v == Empty.INSTANCE && R.nextBoolean()) {
            return new long[] {HashOps.mixString(state, v), items}; // the empty String
        }
        if (ValueHash.stringHash(v) != 0) {
            return new long[] {HashOps.mixString(state, v), items};
        }
        long packed = HashOps.walk(state, items, v, depth);
        return new long[] {packed & 0xFFFFFFFFL, packed >> 32};
    }

    static int chains(KT t, int round) {
        int n = 1 + R.nextInt(6);
        Object[] fs = new Object[n];
        for (int i = 0; i < n; i++) {
            fs[i] = aValue(2);
        }
        boolean tuple = n <= 3 && n >= 2 && R.nextBoolean();
        Object whole = tuple ? (n == 2 ? Shapes.tuple2(fs[0], fs[1]) : Shapes.tuple3(fs[0], fs[1], fs[2]))
                : Shapes.record(fs);
        long state = HashOps.mixMarker(OFFSET, tuple ? ValueHash.K_TUPLE : ValueHash.K_RECORD);
        long items = 256;
        for (Object f : fs) {
            if (tuple) {
                // A tuple's fields use no items (walker: slot at depth + 1); the chain carries them through.
                long[] r = field(state, items, f, 1);
                state = r[0];
                items = r[1];
            } else if (items > 0) {
                long[] r = field(state, items, f, 1);
                state = r[0];
                items = r[1] - 1;
            }
        }
        long chain = HashOps.finish(state);
        long walker = ValueHash.hash(whole);
        if (chain != walker) {
            t.eq("chain " + round + " " + whole, walker, chain);
            return 1;
        }
        long packed = HashOps.walk(OFFSET, 256, whole, 0);
        if (HashOps.finish(packed & 0xFFFFFFFFL) != walker) {
            t.eq("walk of the whole " + round, walker, HashOps.finish(packed & 0xFFFFFFFFL));
            return 1;
        }
        return 0;
    }

    // ---- absolute numbers ----------------------------------------------------------------------------

    static void nativeNumbers(KT t) {
        // test/jvm/lowering/hash.mlir (native ecoc -emit=jit).
        t.eq("int 7", 263071662L, HashOps.finish(HashOps.mixInt(OFFSET, 7)));
        t.eq("float 1.5", 593676089L, HashOps.finish(HashOps.mixFloat(OFFSET, 1.5)));
        t.eq("char a", 2277228005L, HashOps.finish(HashOps.mixChar(OFFSET, 97)));
        t.eq("bool True", 311195553L, HashOps.hashBool(1));
        t.eq("bool True word", 311195553L, HashOps.finish(HashOps.mixBoolWord(OFFSET, Boolean.TRUE)));
        t.eq("string ab", 1195040491L, HashOps.hashString(KT.s("ab")));
        Custom c = Shapes.custom(2, Long.valueOf(7), KT.s("ab"));
        t.eq("custom 2 (7, ab)", 2442108173L, ValueHash.hash(c));
        t.eq("custom as walk", 2442108173L, HashOps.finish(HashOps.walk(OFFSET, 256, c, 0) & 0xFFFFFFFFL));
        t.eq("-0.0 hashes as 0.0", ValueHash.hashFloat(0.0), HashOps.finish(HashOps.mixFloat(OFFSET, -0.0)));
        t.eq("empty String is kEmpty", ValueHash.hash(Empty.INSTANCE), HashOps.hashString(Empty.INSTANCE));
        t.eq("hashed step", ValueHash.hash(Shapes.tuple2(FNV.hashed_Int(5), Long.valueOf(1))),
                HashOps.finish(HashOps.mixInt(HashOps.mixHashed(HashOps.mixMarker(OFFSET, 7), FNV.hashed_Int(5)), 1)));
        t.eq("hashHashed is the stored hash", ValueHash.hashInt(-3), HashOps.hashHashed(FNV.hashed_Int(-3)));
        t.ok("finish never 0", HashOps.finish(0x4b47c8b6L ^ 0) != 0);
    }

    static void strings(KT t) {
        // The table loop (short Strings) and the CRC32C intrinsic (long ones) give the same raw state.
        int bad = 0;
        for (int round = 0; round < 3000; round++) {
            int n = 1 + R.nextInt(200);
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < n; i++) {
                sb.append((char) (R.nextInt(3) == 0 ? R.nextInt(0x10000) : 32 + R.nextInt(95)));
            }
            String s = sb.toString();
            int table = 0xFFFFFFFF;
            for (int i = 0; i < n; i++) {
                table = ValueHash.crcUnit(table, s.charAt(i));
            }
            java.util.zip.CRC32C crc = new java.util.zip.CRC32C();
            for (int i = 0; i < n; i++) {
                crc.update(s.charAt(i) & 0xFF);
                crc.update(s.charAt(i) >>> 8);
            }
            if (table != ~(int) crc.getValue() || ValueHash.stringHash(KT.s(s)) != ValueHash.hashFromRaw(table, n)) {
                bad++;
            }
        }
        t.eq("table CRC == CRC32C, and stringHash, over 3000 Strings", 0, bad);
        t.eq("not a String", 0, ValueHash.stringHash(Long.valueOf(1)));
    }

    // ---- walk with items running out --------------------------------------------------------------

    static void walkItems(KT t) {
        // A record whose first field is a 300-element list: the walk leaves items negative, the next field
        // is not hashed (gated), and the walker agrees.
        Object list = aList(0, 300);
        Object rec = Shapes.record(list, Long.valueOf(42));
        long s = HashOps.mixMarker(OFFSET, ValueHash.K_RECORD);
        long packed = HashOps.walk(s, 256, list, 1);
        long items = (packed >> 32) - 1;
        t.ok("items negative after the list", items < 0);
        long state = packed & 0xFFFFFFFFL;
        if (items > 0) {
            state = HashOps.mixInt(state, 42);
        }
        t.eq("record after a long list", ValueHash.hash(rec), HashOps.finish(state));
        long neg = HashOps.walk(OFFSET, -5, Long.valueOf(1), 0);
        t.eq("negative items survive the packing", -5L, neg >> 32);
    }

    // ---- hash slots -----------------------------------------------------------------------------------

    static void slots(KT t) {
        int bad = 0;
        for (int round = 0; round < 2000; round++) {
            Object a = aValue(2), b = aValue(2);
            Object plain = Shapes.custom(3, a, b);
            SlottedO2 s = new SlottedO2(3, a, b);
            long want = ValueHash.hash(plain);
            if (s.slot != 0) {
                bad++;
            }
            Object view = HashOps.view(s);
            if (((Hashed) view).hashLong() != want || s.slot != (int) want || HashOps.value(view) != s) {
                bad++;
            }
            if (ValueHash.hash(s) != want || ((Hashed) FNV.hashed(s)).hashLong() != want) {
                bad++;
            }
            // Slotted and plain are the same value (NaN fields make neither equal to itself).
            boolean selfEq = Structural.equal(plain, Shapes.custom(3, a, b));
            if (Structural.equal(s, plain) != selfEq || Structural.equal(plain, s) != selfEq) {
                bad++;
            }
            // Nested: an outer plain object around a slotted one with a wrong slot hashes as around a plain one.
            SlottedO2 inner = new SlottedO2(3, a, b);
            inner.slot = 12345;
            if (ValueHash.hash(Shapes.tuple2(inner, Long.valueOf(round))) != ValueHash.hash(Shapes.tuple2(plain, Long.valueOf(round)))) {
                bad++;
            }
            long p = HashOps.walk(OFFSET, 256, inner, 0);
            if (HashOps.finish(p & 0xFFFFFFFFL) != want) {
                bad++;
            }
        }
        t.eq("slot mismatches over 2000 slotted objects", 0, bad);
        SlottedJO j = new SlottedJO(1, -7, KT.s("x"));
        t.eq("typed slotted object", ValueHash.hash(Shapes.custom(1, Long.valueOf(-7), KT.s("x"))), ValueHash.hash(j));
        t.ok("a filled slot is read back", j.slot != 0 && ValueHash.hash(j) == (j.slot & 0xFFFFFFFFL));
        t.ok("a slotted object is still its layout class", j instanceof CustomJO);
        Object wrapper = FNV.hashed(Shapes.custom(1, Long.valueOf(-7), KT.s("x")));
        t.ok("view == wrapper", Structural.equal(HashOps.view(new SlottedJO(1, -7, KT.s("x"))), wrapper));
        t.eq("Debug.toString of a slotted object", dbg(Shapes.custom(1, Long.valueOf(-7), KT.s("x"))), dbg(j));
    }

    static String dbg(Object v) {
        return eco.runtime.Rt.str(eco.runtime.Rt.debugToStringUntyped(v));
    }
}
