package rcbench;

import eco.kernel.eco.FNV;
import eco.kernel.eco.RcHashedAccess;
import eco.kernel.eco.ValueHash;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.shape.Tuple2JJ;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.function.IntToLongFunction;

/**
 * Micro-benchmark for RC-hashing.md section 5: the generic walker (eco.kernel.eco.ValueHash, what the JVM
 * profile uses today) against typed hashing (what lowering eco.hash / eco.hash.mix chains and a hash slot
 * would run), on representative keys. Every typed result is checked bit-exact against the walker first.
 * Usage: java -cp classes:eco-runtime.jar rcbench.Bench [rounds]
 */
public final class Bench {
    static final int N = 1024;
    static volatile long sink;

    /** A String with a cached raw CRC state, as a future ElmString with a HEAP_088-style slot. */
    static final class CachedStr {
        final String s;
        int raw;

        CachedStr(String s) { this.s = s; }

        int stringHash() {
            int r = raw;
            if (r == 0) {
                r = Crc.rawTable(s);
                raw = r;
            }
            return Crc.nonZero(Crc.fmix32(r ^ s.length()));
        }
    }

    static final String[] WORDS = {
        "Dict", "List", "Maybe", "Compiler.IR.Mono", "Compiler.Monomorphize.Solver.Engine", "Array", "String",
        "Kv", "MonoType", "SpecKey", "toptNodes", "lssSignatures", "groundLoads", "Hash", "Basics", "Result",
        "Platform.Cmd", "Json.Decode", "Set", "Char", "Tuple", "Bitwise", "aliasMemo", "callMemo", "Intern",
    };

    public static void main(String[] args) {
        only = args.length > 0 ? args[0] : "";
        int rounds = args.length > 1 ? Integer.parseInt(args[1]) : 15;
        long[] ints = new long[N];
        Object[] boxedInts = new Object[N];
        String[] strs = new String[N];
        CachedStr[] cached = new CachedStr[N];
        Tuple2[] pairs = new Tuple2[N];
        Custom[] nodes = new Custom[N];
        NodeO3H[] slotted = new NodeO3H[N];
        Object[] hashedStrPairs = new Object[N];
        java.util.Random r = new java.util.Random(42);
        Object hInt = FNV.hashed(Rt.nullCons(0));
        Object hStr = FNV.hashed(Rt.nullCons(4));
        for (int i = 0; i < N; i++) {
            ints[i] = r.nextLong() >> r.nextInt(64);
            boxedInts[i] = Long.valueOf(ints[i]);
            String w = WORDS[i % WORDS.length] + (i / WORDS.length == 0 ? "" : Integer.toString(i / WORDS.length));
            strs[i] = w;
            cached[i] = new CachedStr(w);
            pairs[i] = Shapes.tuple2JJ(r.nextInt(5000), r.nextInt(5000));
            // MCustom (Canonical ("elm", "core") <module>) <name> [ Hashed MInt, Hashed MString ] (Compiler.IR.Mono)
            Object canonical = Shapes.custom(0, Rt.tuple2("elm", "core"), WORDS[i % WORDS.length]);
            Object argsList = Rt.cons(hInt, Rt.cons(hStr, Empty.INSTANCE));
            nodes[i] = Shapes.custom(9, canonical, w, argsList);
            slotted[i] = new NodeO3H(9, canonical, w, argsList);
            hashedStrPairs[i] = Rt.tuple2(FNV.hashed(nodes[i]), w);
        }

        // ---- bit-exactness first ----
        int bad = 0;
        for (int i = 0; i < N; i++) {
            if (TypedHash.hashInt(ints[i]) != ValueHash.hash(boxedInts[i])) bad++;
            if (TypedHash.hashString(strs[i]) != ValueHash.hash(strs[i])) bad++;
            if (TypedHash.finish(mixStr(cached[i])) != ValueHash.hash(strs[i])) bad++;
            if (pairHash(pairs[i]) != ValueHash.hash(pairs[i])) bad++;
            if (hashedStrPairHash((Tuple2) hashedStrPairs[i]) != ValueHash.hash(hashedStrPairs[i])) bad++;
            if (ValueHash.hash(slotted[i]) != ValueHash.hash(nodes[i])) bad++;
            if (TypedHash.slotHash(slotted[i]) != ValueHash.hash(nodes[i])) bad++;
            if (Crc.rawIntrinsicAlloc(strs[i]) != Crc.rawTable(strs[i])) bad++;
            byte[] l1 = strs[i].getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            if (Crc.rawTableLatin1(l1, 0, l1.length) != Crc.rawTable(strs[i])) bad++;
        }
        String longStr = "x".repeat(5000) + "é中";
        if (TypedHash.hashString(longStr) != ValueHash.hash(longStr)) bad++;
        if (Crc.rawTable(longStr) != Crc.rawIntrinsicAlloc(longStr)) bad++;
        if (only.isEmpty()) System.out.println("bit-exact mismatches: " + bad);
        if (bad != 0) System.exit(1);
        for (int i = 0; i < N; i++) slotted[i] = new NodeO3H(9, slotted[i].f0, slotted[i].f1, slotted[i].f2); // empty slots again

        List<String[]> rows = new ArrayList<>();
        run(rows, rounds, "int  generic ValueHash.hash(Long)", i -> ValueHash.hash(boxedInts[i]));
        run(rows, rounds, "int  twin FNV.hash$J_J(long) (today)", i -> FNV.hash$J_J(ints[i]));
        run(rows, rounds, "int  typed inline mixInt+finish", i -> TypedHash.hashInt(ints[i]));
        run(rows, rounds, "str  generic ValueHash.hash(String)", i -> ValueHash.hash(strs[i]));
        run(rows, rounds, "str  typed, table CRC32C, no cache", i -> TypedHash.hashString(strs[i]));
        run(rows, rounds, "str  typed, cached raw (slot)", i -> TypedHash.finish(mixStr(cached[i])));
        run(rows, rounds, "str  CRC32C intrinsic+alloc raw only", i -> Crc.rawIntrinsicAlloc(strs[i]));
        run(rows, rounds, "str  table CRC32C raw only", i -> Crc.rawTable(strs[i]));
        run(rows, rounds, "(Int,Int) generic ValueHash.hash", i -> ValueHash.hash(pairs[i]));
        run(rows, rounds, "(Int,Int) typed chain", i -> pairHash(pairs[i]));
        run(rows, rounds, "(Hashed,String) generic", i -> ValueHash.hash(hashedStrPairs[i]));
        run(rows, rounds, "(Hashed,String) typed chain", i -> hashedStrPairHash((Tuple2) hashedStrPairs[i]));
        run(rows, rounds, "MCustom node generic ValueHash.hash", i -> ValueHash.hash(nodes[i]));
        run(rows, rounds, "MCustom node FNV.hashed (hashChild today)", i -> ((eco.kernel.eco.Hashed) FNV.hashed(nodes[i])).hash);
        run(rows, rounds, "MCustom node slot read (filled)", i -> TypedHash.slotHash(slotted[i]));
        run(rows, rounds, "MCustom node slot + new Hashed (hashChild)", i -> ((eco.kernel.eco.Hashed) RcHashedAccess.wrap((int) TypedHash.slotHash(slotted[i]), slotted[i])).hash);
                for (String[] row : rows) System.out.printf("%-46s %10s %10s%n", row[0], row[1], row[2]);
    }

    static int mixStr(CachedStr c) {
        int h = TypedHash.OFFSET;
        h = (h ^ TypedHash.K_STRING) * TypedHash.PRIME;
        return (h ^ c.stringHash()) * TypedHash.PRIME;
    }

    /** The chain Expr.generateTypedHash emits for (Int, Int): marker 7, int, int (items 256 > 0), finish. */
    static long pairHash(Tuple2 t) {
        Tuple2JJ p = (Tuple2JJ) t;
        int h = TypedHash.mixMarker(TypedHash.OFFSET, 7);
        h = TypedHash.mixInt(h, p.a);
        h = TypedHash.mixInt(h, p.b);
        return TypedHash.finish(h);
    }

    /** The chain for (Hashed a, String): marker 7, hashed, string. */
    static long hashedStrPairHash(Tuple2 t) {
        int h = TypedHash.mixMarker(TypedHash.OFFSET, 7);
        h = TypedHash.mixHashed(h, t.get(0));
        h = TypedHash.mixString(h, t.get(1));
        return TypedHash.finish(h);
    }

    static String only = "";

    static void run(List<String[]> rows, int rounds, String name, IntToLongFunction f) {
        if (!only.isEmpty() && !name.startsWith(only)) return;
        if (only.isEmpty()) { rows.add(new String[] {name, "-", "-"}); return; }
        int passes = 2000;
        for (int w = 0; w < 10; w++) pass(f, passes);
        double[] ns = new double[rounds];
        for (int k = 0; k < rounds; k++) {
            long t0 = System.nanoTime();
            pass(f, passes);
            ns[k] = (System.nanoTime() - t0) / (double) (passes * (long) N);
        }
        Arrays.sort(ns);
        rows.add(new String[] {name, String.format("%.2f", ns[rounds / 2]), String.format("%.2f", ns[0])});
    }

    static void pass(IntToLongFunction f, int passes) {
        long acc = 0;
        for (int p = 0; p < passes; p++) {
            for (int i = 0; i < N; i++) acc += f.applyAsLong(i);
        }
        sink = acc;
    }
}
