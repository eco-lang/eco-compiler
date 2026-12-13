package runtime;

import eco.kernel.eco.ValueHash;
import eco.runtime.EStr;
import eco.runtime.EStrBuilder;
import eco.runtime.EStrs;
import eco.runtime.ERope;
import eco.runtime.Empty;
import java.util.SplittableRandom;
import runtime.support.T;

/**
 * The String library's public API at scale (plans/jvm-phase5-01-string-library.md): ropes of
 * 100,000 mixed-width appends and of 1,000,000 leaves, left- and right-deep, read and hashed on a
 * thread with a 512 KiB stack (no reader may recurse on rope depth, H4); and the String hash equal
 * to {@code eco.kernel.eco.ValueHash}'s on the same text in every form (H5). The per-operation
 * oracle tests over every form are in {@code eco.runtime.EStrOracleTest}.
 */
public final class EStrsTest {
    private EStrsTest() {}

    static T t;

    public static void main(String[] args) throws InterruptedException {
        t = T.start("EStrsTest");
        Throwable[] failure = new Throwable[1];
        Thread th = new Thread(null, () -> {
            try {
                valueHash();
                appendChain();
                millionLeaves();
            } catch (Throwable e) {
                failure[0] = e;
            }
        }, "estrs-small-stack", 512 * 1024);
        th.start();
        th.join();
        if (failure[0] != null) {
            failure[0].printStackTrace(System.out);
            t.ok("no exception (" + failure[0] + ")", false);
        }
        t.done();
    }

    /** {@code ValueHash.hash} of a String: FNV-1a over [kString, stringHash], finished (ValueHash.java). */
    static long walkerOf(int stringHash) {
        int h = 0x811C9DC5;
        h = (h ^ 4) * 16777619;
        h = (h ^ stringHash) * 16777619;
        return EStrs.finishRaw(h, 0) & 0xFFFFFFFFL;
    }

    static void valueHash() {
        SplittableRandom r = new SplittableRandom(7);
        String[] atoms = {"a", "Q", "é", "λ", "😀", "\ud800", "\udfff", "￿", "~"};
        for (int i = 0; i < 2000; i++) {
            StringBuilder sb = new StringBuilder();
            int n = 1 + r.nextInt(i < 1000 ? 40 : 3000);
            boolean ascii = r.nextBoolean();
            while (sb.length() < n) {
                sb.append(ascii ? String.valueOf((char) r.nextInt(0x80)) : atoms[r.nextInt(atoms.length)]);
            }
            String s = sb.toString();
            long want = walkerOf(ValueHash.hashFromRaw(crc32cRaw(s), s.length()));
            Object flat = EStrs.fromJava(s);
            Object wide = EStrs.ownUnits(s.toCharArray(), 0, s.length());
            Object built = new EStrBuilder().appendJava(s).build();
            int cut = r.nextInt(s.length() + 1);
            Object rope = EStrs.append(EStrs.fromJava(s.substring(0, cut)), EStrs.fromJava(s.substring(cut)));
            Object pad = EStrs.fromJava("#" + s);
            Object slice = EStrs.restFrom(0, pad);
            for (Object v : new Object[] {flat, wide, built, rope, slice}) {
                t.eq("ValueHash " + n + " " + v.getClass().getSimpleName(), want, walkerOf(EStrs.hash(v)));
            }
        }
        t.eq("ValueHash of Empty walks kEmpty, not the String hash", ValueHash.hash(Empty.INSTANCE),
                ValueHash.hash(EStrs.fromJava("")));
    }

    /**
     * The raw String hash computed independently of the runtime (value-hash.md v4): the JDK's
     * CRC32C over the units as little-endian byte pairs, un-inverted.
     */
    static int crc32cRaw(String s) {
        java.util.zip.CRC32C c = new java.util.zip.CRC32C();
        byte[] b = new byte[s.length() * 2];
        for (int i = 0; i < s.length(); i++) {
            b[2 * i] = (byte) s.charAt(i);
            b[2 * i + 1] = (byte) (s.charAt(i) >>> 8);
        }
        c.update(b);
        return ~(int) c.getValue();
    }

    static void appendChain() {
        SplittableRandom r = new SplittableRandom(11);
        String[] pieces = {"let ", "x", " = ", "λ", "\ud83d", "\ude00", "😀", "abcdefghij", "\n", "été"};
        StringBuilder oracle = new StringBuilder();
        Object s = Empty.INSTANCE;
        for (int i = 0; i < 100_000; i++) {
            String p = pieces[r.nextInt(pieces.length)];
            oracle.append(p);
            s = EStrs.append(s, EStrs.fromJava(p));
            if (i % 9973 == 0) {
                EStrs.hashRaw(s); // some prefixes hashed: later hashes compose from them
            }
        }
        String o = oracle.toString();
        t.ok("100k appends: a rope", s instanceof ERope);
        t.eq("100k appends: length", o.length(), EStrs.length(s));
        Object rebuilt = EStrs.fromJava(o);
        t.eq("100k appends: hashRaw (streamed/composed, not flattened)", EStrs.hashRaw(rebuilt), EStrs.hashRaw(s));
        t.eq("100k appends: hash", EStrs.hash(rebuilt), EStrs.hash(s));
        t.ok("100k appends: equal", EStrs.equal(s, rebuilt) && EStrs.equal(rebuilt, s));
        t.eq("100k appends: compare", 0, EStrs.compare(s, rebuilt));
        t.eq("100k appends: fnv", EStrs.fnv1a64(1, rebuilt), EStrs.fnv1a64(1, s));
        t.ok("100k appends: toUtf8", java.util.Arrays.equals(EStrs.toUtf8(rebuilt), EStrs.toUtf8(s)));
        boolean units = true;
        for (int k = 0; k < 1000; k++) {
            int i = r.nextInt(o.length());
            units &= EStrs.unitAt(s, i) == o.charAt(i);
            long d = r.nextInt(o.length() + 2);
            String dl = d >= o.length() ? "" : o.substring((int) d);
            units &= EStrs.charFrom(d, s) == (dl.isEmpty() ? -1 : dl.codePointAt(0));
            units &= EStrs.toJava(EStrs.restFrom(d, s)).equals(dl.isEmpty() ? "" : dl.substring(Character.charCount(dl.codePointAt(0))));
            int a = r.nextInt(o.length());
            int b = a + r.nextInt(Math.min(o.length() - a, 400) + 1);
            units &= EStrs.toJava(EStrs.slice(a, b, s)).equals(o.substring(a, b));
        }
        t.ok("100k appends: unitAt/charFrom/restFrom/slice", units);
        t.eq("100k appends: toJava", o, EStrs.toJava(s));
        t.eq("100k appends: indexOf", o.indexOf("étéx", 5000), EStrs.indexOf(s, EStrs.fromJava("étéx"), 5000));
        // The same text appended the other way round (a right-deep chain) is equal.
        Object right = Empty.INSTANCE;
        String[] chosen = new String[100_000];
        for (int i = 0; i < chosen.length; i++) {
            chosen[i] = pieces[r.nextInt(pieces.length)];
            right = EStrs.append(EStrs.fromJava(chosen[i]), right);
        }
        StringBuilder ro = new StringBuilder();
        for (int i = chosen.length - 1; i >= 0; i--) {
            ro.append(chosen[i]);
        }
        t.eq("right-deep: hash", EStrs.hashRaw(EStrs.fromJava(ro.toString())), EStrs.hashRaw(right));
        t.eq("right-deep: content", ro.toString(), EStrs.toJava(right));
    }

    static void millionLeaves() {
        Object x = EStrs.fromJava("x");
        Object y = EStrs.fromJava("λ");
        Object left = Empty.INSTANCE;
        Object rightDeep = Empty.INSTANCE;
        for (int i = 0; i < 1_000_000; i++) {
            Object leaf = (i & 1) == 0 ? x : y;
            left = EStrs.append(left, leaf);
            rightDeep = EStrs.append(((999_999 - i) & 1) == 0 ? x : y, rightDeep);
        }
        t.ok("1M leaves: ropes", left instanceof ERope && rightDeep instanceof ERope);
        t.eq("1M leaves: length", 1_000_000, EStrs.length(left));
        t.ok("1M leaves: height saturates at 63", ((ERope) left).height() == 63);
        StringBuilder o = new StringBuilder();
        for (int i = 0; i < 1_000_000; i++) {
            o.append((i & 1) == 0 ? 'x' : 'λ');
        }
        String text = o.toString();
        int raw = EStrs.hashRaw(EStrs.fromJava(text));
        t.eq("1M leaves: hashRaw (left-deep, streamed)", raw, EStrs.hashRaw(left));
        t.eq("1M leaves: utf8Length", 1_500_000L, EStrs.utf8Length(left));
        t.ok("1M leaves: isAscii", !EStrs.isAscii(left));
        t.eq("1M leaves: fnv", EStrs.fnv1a64(3, EStrs.fromJava(text)), EStrs.fnv1a64(3, left));
        EStr f = EStrs.flat(left);
        t.eq("1M leaves: flat", text, f.toString());
        t.ok("1M leaves: unconsChar/charFrom", EStrs.unconsChar(rightDeep) == 'x'
                && EStrs.charFrom(999_999, rightDeep) == 0x3bb);
        t.ok("1M leaves: equal across shapes", EStrs.equal(left, rightDeep));
        t.eq("1M leaves: compare", 0, EStrs.compare(rightDeep, left));
        t.eq("1M leaves: right-deep hash", raw, EStrs.hashRaw(rightDeep));
        Object mid = EStrs.slice(400_000, 400_300, rightDeep);
        t.eq("1M leaves: slice", text.substring(400_000, 400_300), EStrs.toJava(mid));
        Object both = EStrs.append(left, rightDeep);
        t.eq("1M leaves: rope of ropes", 2_000_000, EStrs.length(both));
        EStrBuilder b = new EStrBuilder();
        b.append(both);
        t.eq("1M leaves: builder over segments", text + text, EStrs.toJava(b.build()));
        EStrs.Segments it = new EStrs.Segments(rightDeep);
        int runs = 0;
        int units = 0;
        for (EStr e; (e = it.next()) != null;) {
            runs++;
            units += e.length();
        }
        t.ok("1M leaves: Segments walks the runs", units == 1_000_000 && runs >= 1);
    }
}
