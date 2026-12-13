package rd;

import eco.kernel.elm.JsArray;
import eco.runtime.Closure;

/**
 * RD item 7a: JsArray.foldl over Int elements through the kernel loop (the closure applied through its
 * typed entry call_JJ_J inside eco.kernel.elm.JsArray.foldl$OJO_J, a call site shared by every fold in
 * the program) against a call-site loop that calls the callback's static target directly (what an
 * inline eco.array.foldl expansion with a named callee would emit). Also the boxed-accumulator fold
 * (JsArray.foldl -> foldO -> call2) against a direct loop.
 *
 * Shapes: "leaves" = an elm/core Array of 1M Ints as 31,250 JsArrays of 32 (Array.foldl folds each
 * leaf with JsArray.foldl); "flat" = one long[] of 1M.
 */
public final class FoldBench {
    // Static targets, as generated code has one static method per lambda.
    static long add(long x, long acc) { return acc + x; }
    static long t1(long x, long acc) { return acc ^ x; }
    static long t2(long x, long acc) { return acc + 2 * x; }
    static long t3(long x, long acc) { return acc - x; }
    static long t4(long x, long acc) { return Math.max(acc, x); }
    static long t5(long x, long acc) { return acc * 31 + x; }
    static long t6(long x, long acc) { return acc | x; }
    static long t7(long x, long acc) { return acc + (x & 7); }
    static Object addO(Object x, Object acc) { return ((String) x).length() > ((String) acc).length() ? x : acc; }

    // Closure classes forwarding to the targets (as generated eco.program.fn classes do).
    static final class C0 extends Closure { C0() { super(2, KIND_INT); } @Override public long call_JJ_J(long a, long b) { return add(a, b); } @Override public Object call2(Object a, Object b) { return add((Long) a, (Long) b); } }
    static final class C1 extends Closure { C1() { super(2, KIND_INT); } @Override public long call_JJ_J(long a, long b) { return t1(a, b); } @Override public Object call2(Object a, Object b) { return t1((Long) a, (Long) b); } }
    static final class C2 extends Closure { C2() { super(2, KIND_INT); } @Override public long call_JJ_J(long a, long b) { return t2(a, b); } @Override public Object call2(Object a, Object b) { return t2((Long) a, (Long) b); } }
    static final class C3 extends Closure { C3() { super(2, KIND_INT); } @Override public long call_JJ_J(long a, long b) { return t3(a, b); } @Override public Object call2(Object a, Object b) { return t3((Long) a, (Long) b); } }
    static final class C4 extends Closure { C4() { super(2, KIND_INT); } @Override public long call_JJ_J(long a, long b) { return t4(a, b); } @Override public Object call2(Object a, Object b) { return t4((Long) a, (Long) b); } }
    static final class C5 extends Closure { C5() { super(2, KIND_INT); } @Override public long call_JJ_J(long a, long b) { return t5(a, b); } @Override public Object call2(Object a, Object b) { return t5((Long) a, (Long) b); } }
    static final class C6 extends Closure { C6() { super(2, KIND_INT); } @Override public long call_JJ_J(long a, long b) { return t6(a, b); } @Override public Object call2(Object a, Object b) { return t6((Long) a, (Long) b); } }
    static final class C7 extends Closure { C7() { super(2, KIND_INT); } @Override public long call_JJ_J(long a, long b) { return t7(a, b); } @Override public Object call2(Object a, Object b) { return t7((Long) a, (Long) b); } }
    static final class CO extends Closure { CO() { super(2); } @Override public Object call2(Object a, Object b) { return addO(a, b); } }
    static final class CO2 extends Closure { CO2() { super(2); } @Override public Object call2(Object a, Object b) { return b; } }
    static final class CO3 extends Closure { CO3() { super(2); } @Override public Object call2(Object a, Object b) { return a; } }

    // The call-site loop an inline expansion emits: length, checkcast to the element kind's class, direct call.
    static long foldDirect(Object arr, long acc) {
        if (eco.runtime.JsArrays.length(arr) == 0) {
            return acc;
        }
        long[] a = (long[]) arr;
        for (int i = 0; i < a.length; i++) {
            acc = add(a[i], acc);
        }
        return acc;
    }

    static Object foldDirectO(Object arr, Object acc) {
        if (eco.runtime.JsArrays.length(arr) == 0) {
            return acc;
        }
        Object[] a = (Object[]) arr;
        for (int i = 0; i < a.length; i++) {
            acc = addO(a[i], acc);
        }
        return acc;
    }

    static final String[] WORDS = {"a", "bb", "ccc", "dd", "e", "ffff", "gg", "h", "iii", "jj"};
    static long sink;
    static Object sinkO;

    public static void main(String[] args) {
        int total = 1 << 20;
        long[] flat = new long[total];
        for (int i = 0; i < total; i++) flat[i] = i;
        Object[] leaves = new Object[total / 32];
        for (int k = 0; k < leaves.length; k++) {
            long[] l = new long[32];
            for (int i = 0; i < 32; i++) l[i] = k * 32L + i;
            leaves[k] = l;
        }
        Object[] strLeaves = new Object[total / 32];
        for (int k = 0; k < strLeaves.length; k++) {
            Object[] l = new Object[32];
            for (int i = 0; i < 32; i++) l[i] = WORDS[i % WORDS.length];
            strLeaves[k] = l;
        }
        boolean polluted = args.length == 0 || !args[0].equals("mono");
        Closure[] cs = {new C0(), new C1(), new C2(), new C3(), new C4(), new C5(), new C6(), new C7()};
        Closure[] cos = {new CO(), new CO2(), new CO3()};
        if (polluted) {
            // Profile pollution: every fold in a program shares the kernel's call site.
            for (int r = 0; r < 200; r++) {
                for (Closure c : cs) {
                    for (int k = 0; k < 2000; k++) sink += JsArray.foldl$OJO_J(c, 0, leaves[k]);
                }
                for (Closure c : cos) {
                    for (int k = 0; k < 2000; k++) sinkO = JsArray.foldl(c, "", strLeaves[k]);
                }
            }
        }
        Closure add = cs[0];
        Closure addO = cos[0];
        String[] names = {"kernel leaves", "direct leaves", "kernel flat", "direct flat", "kernelO leaves", "directO leaves"};
        int reps = 15;
        double[][] t = new double[names.length][reps];
        for (int r = 0; r < reps; r++) {
            for (int which = 0; which < names.length; which++) {
                long t0 = System.nanoTime();
                for (int it = 0; it < 10; it++) {
                    switch (which) {
                        case 0 -> { long acc = 0; for (Object l : leaves) acc = JsArray.foldl$OJO_J(add, acc, l); sink += acc; }
                        case 1 -> { long acc = 0; for (Object l : leaves) acc = foldDirect(l, acc); sink += acc; }
                        case 2 -> sink += JsArray.foldl$OJO_J(add, 0, flat);
                        case 3 -> sink += foldDirect(flat, 0);
                        case 4 -> { Object acc = ""; for (Object l : strLeaves) acc = JsArray.foldl(addO, acc, l); sinkO = acc; }
                        default -> { Object acc = ""; for (Object l : strLeaves) acc = foldDirectO(l, acc); sinkO = acc; }
                    }
                }
                t[which][r] = (System.nanoTime() - t0) / 10.0 / total;
            }
        }
        System.out.println("FoldBench (" + (polluted ? "kernel call site polluted by 8+3 closure classes" : "monomorphic") + "), ns per element, median of " + reps + " (min):");
        for (int which = 0; which < names.length; which++) {
            double[] s = t[which].clone();
            java.util.Arrays.sort(s);
            System.out.printf("  %-16s %7.3f  (%7.3f)%n", names[which], s[reps / 2], s[0]);
        }
        System.out.println("sink " + (sink & 1) + (sinkO == null ? "" : ""));
    }
}
