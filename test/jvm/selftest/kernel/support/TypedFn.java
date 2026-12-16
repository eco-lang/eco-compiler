package kernel.support;

import eco.runtime.Closure;
import eco.runtime.Rt;

/**
 * Closures shaped as generated closure classes (design_docs/jvm-backend/closures-and-calls.md §6.5) for every
 * signature of the runtime set R: each overrides its boxed entry and exactly the typed entry of its own
 * signature, and counts the calls that arrive through that typed entry ({@link #typedHits}). The body is a
 * boxed Java function, so a test can compare a kernel's result with a typed closure (typed entry taken)
 * against the same function behind {@link Closure#ofFn1} (base entries) and against a typed closure of
 * another signature (the base fallback). Kernel callback tests of sub-plan 04 (plans/jvm-phase4-04-kernel-callbacks.md).
 */
public final class TypedFn {
    private TypedFn() {}

    /** Calls that arrived through the typed entry of a closure made here, all closures together. */
    public static long typedHits;

    /** Calls that arrived through the boxed entry of a closure made here. */
    public static long boxedHits;

    /** Resets both counters. */
    public static void reset() {
        typedHits = 0;
        boxedHits = 0;
    }

    /** A closure of stage signature {@code sig} (one of {@link Closure#TYPED_ENTRIES}) computing {@code f}, one argument. */
    public static Closure of1(String sig, Closure.Fn1 f) {
        return switch (sig) {
            case "O_J" -> new SO_J(f);
            case "O_D" -> new SO_D(f);
            case "O_C" -> new SO_C(f);
            case "J_O" -> new SJ_O(f);
            case "J_J" -> new SJ_J(f);
            case "J_D" -> new SJ_D(f);
            case "J_C" -> new SJ_C(f);
            case "D_O" -> new SD_O(f);
            case "D_J" -> new SD_J(f);
            case "D_D" -> new SD_D(f);
            case "D_C" -> new SD_C(f);
            case "C_O" -> new SC_O(f);
            case "C_J" -> new SC_J(f);
            case "C_D" -> new SC_D(f);
            case "C_C" -> new SC_C(f);
            default -> throw new IllegalArgumentException("not a one-argument signature of R: " + sig);
        };
    }

    /** A closure of stage signature {@code sig} computing {@code f}, two arguments. */
    public static Closure of2(String sig, Closure.Fn2 f) {
        return switch (sig) {
            case "CC_C" -> new SCC_C(f);
            case "CD_D" -> new SCD_D(f);
            case "CJ_J" -> new SCJ_J(f);
            case "CO_O" -> new SCO_O(f);
            case "DC_C" -> new SDC_C(f);
            case "DD_D" -> new SDD_D(f);
            case "DJ_J" -> new SDJ_J(f);
            case "DO_O" -> new SDO_O(f);
            case "JC_C" -> new SJC_C(f);
            case "JC_D" -> new SJC_D(f);
            case "JC_J" -> new SJC_J(f);
            case "JC_O" -> new SJC_O(f);
            case "JD_C" -> new SJD_C(f);
            case "JD_D" -> new SJD_D(f);
            case "JD_J" -> new SJD_J(f);
            case "JD_O" -> new SJD_O(f);
            case "JJ_C" -> new SJJ_C(f);
            case "JJ_D" -> new SJJ_D(f);
            case "JJ_J" -> new SJJ_J(f);
            case "JJ_O" -> new SJJ_O(f);
            case "JO_C" -> new SJO_C(f);
            case "JO_D" -> new SJO_D(f);
            case "JO_J" -> new SJO_J(f);
            case "JO_O" -> new SJO_O(f);
            case "OC_C" -> new SOC_C(f);
            case "OD_D" -> new SOD_D(f);
            case "OJ_J" -> new SOJ_J(f);
            case "OJ_O" -> new SOJ_O(f);
            default -> throw new IllegalArgumentException("not a two-argument signature of R: " + sig);
        };
    }

    private static final class SO_J extends Closure.Of1 {
        private final Closure.Fn1 f;

        SO_J(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public long call_O_J(Object a) {
            typedHits++;
            return Closure.resultJ(f.apply(a));
        }
    }

    private static final class SO_D extends Closure.Of1 {
        private final Closure.Fn1 f;

        SO_D(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public double call_O_D(Object a) {
            typedHits++;
            return Closure.resultD(f.apply(a));
        }
    }

    private static final class SO_C extends Closure.Of1 {
        private final Closure.Fn1 f;

        SO_C(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public int call_O_C(Object a) {
            typedHits++;
            return Closure.resultC(f.apply(a));
        }
    }

    private static final class SJ_O extends Closure.Of1 {
        private final Closure.Fn1 f;

        SJ_O(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public Object call_J_O(long a) {
            typedHits++;
            return f.apply(Rt.boxInt(a));
        }
    }

    private static final class SJ_J extends Closure.Of1 {
        private final Closure.Fn1 f;

        SJ_J(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public long call_J_J(long a) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxInt(a)));
        }
    }

    private static final class SJ_D extends Closure.Of1 {
        private final Closure.Fn1 f;

        SJ_D(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public double call_J_D(long a) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxInt(a)));
        }
    }

    private static final class SJ_C extends Closure.Of1 {
        private final Closure.Fn1 f;

        SJ_C(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public int call_J_C(long a) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxInt(a)));
        }
    }

    private static final class SD_O extends Closure.Of1 {
        private final Closure.Fn1 f;

        SD_O(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public Object call_D_O(double a) {
            typedHits++;
            return f.apply(Rt.boxFloat(a));
        }
    }

    private static final class SD_J extends Closure.Of1 {
        private final Closure.Fn1 f;

        SD_J(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public long call_D_J(double a) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxFloat(a)));
        }
    }

    private static final class SD_D extends Closure.Of1 {
        private final Closure.Fn1 f;

        SD_D(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public double call_D_D(double a) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxFloat(a)));
        }
    }

    private static final class SD_C extends Closure.Of1 {
        private final Closure.Fn1 f;

        SD_C(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public int call_D_C(double a) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxFloat(a)));
        }
    }

    private static final class SC_O extends Closure.Of1 {
        private final Closure.Fn1 f;

        SC_O(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public Object call_C_O(int a) {
            typedHits++;
            return f.apply(Rt.boxChar(a));
        }
    }

    private static final class SC_J extends Closure.Of1 {
        private final Closure.Fn1 f;

        SC_J(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public long call_C_J(int a) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxChar(a)));
        }
    }

    private static final class SC_D extends Closure.Of1 {
        private final Closure.Fn1 f;

        SC_D(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public double call_C_D(int a) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxChar(a)));
        }
    }

    private static final class SC_C extends Closure.Of1 {
        private final Closure.Fn1 f;

        SC_C(Closure.Fn1 f) {
            this.f = f;
        }

        @Override
        public Object call1(Object a) {
            boxedHits++;
            return f.apply(a);
        }

        @Override
        public int call_C_C(int a) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxChar(a)));
        }
    }

    private static final class SCC_C extends Closure.Of2 {
        private final Closure.Fn2 f;

        SCC_C(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public int call_CC_C(int a, int b) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxChar(a), Rt.boxChar(b)));
        }
    }

    private static final class SCD_D extends Closure.Of2 {
        private final Closure.Fn2 f;

        SCD_D(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public double call_CD_D(int a, double b) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxChar(a), Rt.boxFloat(b)));
        }
    }

    private static final class SCJ_J extends Closure.Of2 {
        private final Closure.Fn2 f;

        SCJ_J(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public long call_CJ_J(int a, long b) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxChar(a), Rt.boxInt(b)));
        }
    }

    private static final class SCO_O extends Closure.Of2 {
        private final Closure.Fn2 f;

        SCO_O(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public Object call_CO_O(int a, Object b) {
            typedHits++;
            return f.apply(Rt.boxChar(a), b);
        }
    }

    private static final class SDC_C extends Closure.Of2 {
        private final Closure.Fn2 f;

        SDC_C(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public int call_DC_C(double a, int b) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxFloat(a), Rt.boxChar(b)));
        }
    }

    private static final class SDD_D extends Closure.Of2 {
        private final Closure.Fn2 f;

        SDD_D(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public double call_DD_D(double a, double b) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxFloat(a), Rt.boxFloat(b)));
        }
    }

    private static final class SDJ_J extends Closure.Of2 {
        private final Closure.Fn2 f;

        SDJ_J(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public long call_DJ_J(double a, long b) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxFloat(a), Rt.boxInt(b)));
        }
    }

    private static final class SDO_O extends Closure.Of2 {
        private final Closure.Fn2 f;

        SDO_O(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public Object call_DO_O(double a, Object b) {
            typedHits++;
            return f.apply(Rt.boxFloat(a), b);
        }
    }

    private static final class SJC_C extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJC_C(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public int call_JC_C(long a, int b) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxInt(a), Rt.boxChar(b)));
        }
    }

    private static final class SJC_D extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJC_D(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public double call_JC_D(long a, int b) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxInt(a), Rt.boxChar(b)));
        }
    }

    private static final class SJC_J extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJC_J(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public long call_JC_J(long a, int b) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxInt(a), Rt.boxChar(b)));
        }
    }

    private static final class SJC_O extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJC_O(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public Object call_JC_O(long a, int b) {
            typedHits++;
            return f.apply(Rt.boxInt(a), Rt.boxChar(b));
        }
    }

    private static final class SJD_C extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJD_C(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public int call_JD_C(long a, double b) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxInt(a), Rt.boxFloat(b)));
        }
    }

    private static final class SJD_D extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJD_D(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public double call_JD_D(long a, double b) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxInt(a), Rt.boxFloat(b)));
        }
    }

    private static final class SJD_J extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJD_J(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public long call_JD_J(long a, double b) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxInt(a), Rt.boxFloat(b)));
        }
    }

    private static final class SJD_O extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJD_O(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public Object call_JD_O(long a, double b) {
            typedHits++;
            return f.apply(Rt.boxInt(a), Rt.boxFloat(b));
        }
    }

    private static final class SJJ_C extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJJ_C(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public int call_JJ_C(long a, long b) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxInt(a), Rt.boxInt(b)));
        }
    }

    private static final class SJJ_D extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJJ_D(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public double call_JJ_D(long a, long b) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxInt(a), Rt.boxInt(b)));
        }
    }

    private static final class SJJ_J extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJJ_J(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public long call_JJ_J(long a, long b) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxInt(a), Rt.boxInt(b)));
        }
    }

    private static final class SJJ_O extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJJ_O(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public Object call_JJ_O(long a, long b) {
            typedHits++;
            return f.apply(Rt.boxInt(a), Rt.boxInt(b));
        }
    }

    private static final class SJO_C extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJO_C(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public int call_JO_C(long a, Object b) {
            typedHits++;
            return Closure.resultC(f.apply(Rt.boxInt(a), b));
        }
    }

    private static final class SJO_D extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJO_D(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public double call_JO_D(long a, Object b) {
            typedHits++;
            return Closure.resultD(f.apply(Rt.boxInt(a), b));
        }
    }

    private static final class SJO_J extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJO_J(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public long call_JO_J(long a, Object b) {
            typedHits++;
            return Closure.resultJ(f.apply(Rt.boxInt(a), b));
        }
    }

    private static final class SJO_O extends Closure.Of2 {
        private final Closure.Fn2 f;

        SJO_O(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public Object call_JO_O(long a, Object b) {
            typedHits++;
            return f.apply(Rt.boxInt(a), b);
        }
    }

    private static final class SOC_C extends Closure.Of2 {
        private final Closure.Fn2 f;

        SOC_C(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public int call_OC_C(Object a, int b) {
            typedHits++;
            return Closure.resultC(f.apply(a, Rt.boxChar(b)));
        }
    }

    private static final class SOD_D extends Closure.Of2 {
        private final Closure.Fn2 f;

        SOD_D(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public double call_OD_D(Object a, double b) {
            typedHits++;
            return Closure.resultD(f.apply(a, Rt.boxFloat(b)));
        }
    }

    private static final class SOJ_J extends Closure.Of2 {
        private final Closure.Fn2 f;

        SOJ_J(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public long call_OJ_J(Object a, long b) {
            typedHits++;
            return Closure.resultJ(f.apply(a, Rt.boxInt(b)));
        }
    }

    private static final class SOJ_O extends Closure.Of2 {
        private final Closure.Fn2 f;

        SOJ_O(Closure.Fn2 f) {
            this.f = f;
        }

        @Override
        public Object call2(Object a, Object b) {
            boxedHits++;
            return f.apply(a, b);
        }

        @Override
        public Object call_OJ_O(Object a, long b) {
            typedHits++;
            return f.apply(a, Rt.boxInt(b));
        }
    }

}
